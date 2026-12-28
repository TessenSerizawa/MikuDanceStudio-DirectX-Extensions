// ===========================================================================
// ID3DXEffect on FxEffect (see include/mikudancestudio/effect/fx_d3dx_effect.hpp)
// ===========================================================================
// Handles (D3DXHANDLE) are pointers to records owned by the effect; like
// D3DX, every lookup also accepts a name string instead of a handle.
// ===========================================================================
#include "mikudancestudio/effect/fx_d3dx_effect.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <set>
#include <vector>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/effect/fx_effect.hpp"

namespace mikudancestudio::effect {
namespace {

// d3dx9_43 interface ids (d3dx9effect.h)
const GUID kIidBaseEffect = {0x017c18ac, 0x103f, 0x4417, {0x8c, 0x51, 0x6b, 0xf6, 0xef, 0x1e, 0x56, 0xbe}};
const GUID kIidEffect = {0xf6ceb4b3, 0x4e4c, 0x40dd, {0xb8, 0x83, 0x8d, 0x8d, 0xe5, 0xea, 0x0c, 0xd5}};

std::string Lower(std::string s) {
    for (auto& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string WideToUtf8(const wchar_t* text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1)
        WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
    return out;
}

bool ReadFile(const wchar_t* path, std::string* out) {
    FILE* f = _wfopen(path, L"rb");
    if (f == nullptr)
        return false;
    char buffer[65536];
    std::size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
        out->append(buffer, n);
    std::fclose(f);
    return true;
}

// Class/type of an effect type string ("float4x4", "Texture2D<float4>", "string").
void DescribeType(const std::string& typeText, const std::string& arraySuffix,
                  D3DXPARAMETER_DESC* desc) {
    std::string t = Lower(typeText.substr(0, typeText.find('<')));
    desc->Rows = desc->Columns = 1;
    // Objects (string / texture / sampler) have no rows or columns in D3DX:
    // MMEffect checks rows * columns == 0 for MATERIALTEXTURE and friends.
    const bool object = t == "string" || t.rfind("texture", 0) == 0 || t.rfind("sampler", 0) == 0;
    if (object)
        desc->Rows = desc->Columns = 0;
    desc->Elements = 0;
    if (!arraySuffix.empty())
        desc->Elements = static_cast<UINT>(std::strtoul(arraySuffix.c_str() + 1, nullptr, 10));
    if (t == "string") {
        desc->Class = D3DXPC_OBJECT;
        desc->Type = D3DXPT_STRING;
        return;
    }
    if (t.rfind("texture", 0) == 0) {
        // SM4+ effects declare `Texture2D` where D3D9 effects say `texture`.
        // MME's semantics (MATERIALTEXTURE, RENDERCOLORTARGET, ...) accept
        // only D3DXPT_TEXTURE for them, so a 2D texture reports the generic
        // type; 1D / 3D / cube keep their own.
        desc->Class = D3DXPC_OBJECT;
        // `TextureCube<float4>` carries its template argument.
        std::string kind = t.substr(0, t.find('<'));
        kind.erase(kind.find_last_not_of(" \t") + 1);
        desc->Type = kind == "texture1d" ? D3DXPT_TEXTURE1D
                     : kind == "texture3d" ? D3DXPT_TEXTURE3D
                     : kind == "texturecube" ? D3DXPT_TEXTURECUBE
                                             : D3DXPT_TEXTURE;
        return;
    }
    if (t.rfind("sampler", 0) == 0) {
        desc->Class = D3DXPC_OBJECT;
        desc->Type = t == "sampler1d" ? D3DXPT_SAMPLER1D
                     : t == "sampler3d" ? D3DXPT_SAMPLER3D
                     : t == "samplercube" ? D3DXPT_SAMPLERCUBE
                     : t == "sampler" ? D3DXPT_SAMPLER
                                      : D3DXPT_SAMPLER2D;
        return;
    }
    std::size_t base = 0;
    if (t.rfind("float", 0) == 0 || t.rfind("half", 0) == 0 || t.rfind("double", 0) == 0) {
        desc->Type = D3DXPT_FLOAT;
        base = t[0] == 'f' ? 5 : t[0] == 'h' ? 4 : 6;
    } else if (t.rfind("int", 0) == 0 || t.rfind("uint", 0) == 0 || t.rfind("dword", 0) == 0) {
        desc->Type = D3DXPT_INT;
        base = t[0] == 'i' ? 3 : t[0] == 'u' ? 4 : 5;
    } else if (t.rfind("bool", 0) == 0) {
        desc->Type = D3DXPT_BOOL;
        base = 4;
    } else {
        desc->Class = D3DXPC_STRUCT;
        desc->Type = D3DXPT_VOID;
        return;
    }
    const std::string dims = t.substr(base);
    if (dims.empty()) {
        desc->Class = D3DXPC_SCALAR;
    } else if (dims.size() == 1 && std::isdigit(static_cast<unsigned char>(dims[0]))) {
        desc->Class = D3DXPC_VECTOR;
        desc->Columns = static_cast<UINT>(dims[0] - '0');
    } else if (dims.size() == 3 && dims[1] == 'x') {
        desc->Class = D3DXPC_MATRIX_COLUMNS;
        desc->Rows = static_cast<UINT>(dims[0] - '0');
        desc->Columns = static_cast<UINT>(dims[2] - '0');
    } else {
        desc->Class = D3DXPC_SCALAR;
    }
}

std::vector<float> Numbers(const std::string& text) {
    std::vector<float> out;
    std::string t = Lower(text);
    if (t.find("true") != std::string::npos)
        return {1.0f};
    if (t.find("false") != std::string::npos)
        return {0.0f};
    const char* p = text.c_str();
    while (*p != '\0') {
        if (std::isdigit(static_cast<unsigned char>(*p)) || *p == '.' ||
            ((*p == '-' || *p == '+') && (std::isdigit(static_cast<unsigned char>(p[1])) || p[1] == '.'))) {
            if (p != text.c_str() && std::isalpha(static_cast<unsigned char>(p[-1]))) {
                ++p; // digits of a type name such as float2
                continue;
            }
            char* end = nullptr;
            out.push_back(std::strtof(p, &end));
            p = end;
            continue;
        }
        ++p;
    }
    return out;
}

struct AnnotationRecord {
    std::string name, type, value;
    std::vector<float> numbers;
    D3DXPARAMETER_DESC desc{};
};

#ifndef D3DX_PARAMETER_SHARED
#define D3DX_PARAMETER_SHARED (1 << 0) // missing from some d3dx9 headers
#endif

std::atomic<EffectMessageSink> g_messageSink{nullptr};

struct ParameterRecord {
    int index = 0;
    const FxParameter* source = nullptr;
    std::vector<AnnotationRecord> annotations;
    D3DXPARAMETER_DESC desc{};
    IDirect3DBaseTexture9* texture = nullptr; // AddRef'd
    std::string stringValue;
    // `shared` parameters: a one-parameter D3DX effect in the host's effect
    // pool. Its parameter is the shared storage; fx_ holds a copy of it.
    ID3DXEffect* shared = nullptr;
    D3DXHANDLE sharedHandle = nullptr;
};

using CreateD3dxEffectFn = HRESULT(WINAPI*)(IDirect3DDevice9*, LPCVOID, UINT, const D3DXMACRO*,
                                            ID3DXInclude*, DWORD, ID3DXEffectPool*,
                                            ID3DXEffect**, ID3DXBuffer**);
// The host that owns an effect pool has d3dx9_43 loaded already; this library
// does not link against it.
CreateD3dxEffectFn D3dxCreateEffect() {
    static const CreateD3dxEffectFn create = [] {
        HMODULE module = LoadLibraryW(L"d3dx9_43.dll");
        return module != nullptr ? reinterpret_cast<CreateD3dxEffectFn>(reinterpret_cast<void*>(
                                       GetProcAddress(module, "D3DXCreateEffect")))
                                 : nullptr;
    }();
    return create;
}

// The declaration D3DX compiles for a shared parameter ("" when the type has no
// D3D9 counterpart). D3DX matches pool parameters by name, type (with array
// size) and semantic, exactly as between two SM3 effects.
std::string SharedDeclaration(const FxParameter& p, const D3DXPARAMETER_DESC& desc,
                              bool withInitializer) {
    std::string type;
    if (p.klass == FxParameterClass::Texture) {
        // "Texture2D < float4 >" -> "texture2d"
        const std::string t = Lower(p.type.substr(0, p.type.find_first_of("< \t\r\n")));
        type = t == "texture1d"     ? "texture1D"
               : t == "texture2d"   ? "texture2D"
               : t == "texture3d"   ? "texture3D"
               : t == "texturecube" ? "textureCUBE"
                                    : "texture";
    } else if (p.klass == FxParameterClass::Value) {
        type = desc.Type == D3DXPT_FLOAT  ? "float"
               : desc.Type == D3DXPT_INT  ? "int"
               : desc.Type == D3DXPT_BOOL ? "bool"
                                          : "";
        if (type.empty())
            return "";
        if (desc.Class == D3DXPC_VECTOR)
            type += std::to_string(desc.Columns);
        else if (desc.Class != D3DXPC_SCALAR)
            type += std::to_string(desc.Rows) + "x" + std::to_string(desc.Columns);
    } else {
        return "";
    }
    std::string text = "shared " + type + " " + p.name;
    if (desc.Elements != 0)
        text += "[" + std::to_string(desc.Elements) + "]";
    if (!p.semantic.empty())
        text += " : " + p.semantic;
    if (withInitializer && p.klass == FxParameterClass::Value && !p.defaultValue.empty()) {
        const std::size_t count = static_cast<std::size_t>(desc.Rows) * desc.Columns *
                                  (std::max)(1u, desc.Elements);
        text += " = {";
        for (std::size_t i = 0; i < count; ++i) {
            const float v = p.defaultValue.size() == 1 ? p.defaultValue[0]
                            : i < p.defaultValue.size() ? p.defaultValue[i]
                                                        : 0.0f;
            char number[40];
            std::snprintf(number, sizeof(number), desc.Type == D3DXPT_FLOAT ? "%s%.9e" : "%s%.0f",
                          i != 0 ? "," : "", v);
            text += number;
        }
        text += "}";
    }
    return text + ";\ntechnique T { pass P {} }\n"; // D3DX rejects effects without one
}

// HLSL vertex input semantic -> D3DDECLUSAGE (-1: none).
int DeclUsageOf(std::string semantic) {
    for (auto& c : semantic)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    static const char* const kNames[] = {"POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL",
                                         "PSIZE", "TEXCOORD", "TANGENT", "BINORMAL",
                                         "TESSFACTOR", "POSITIONT", "COLOR", "FOG", "DEPTH",
                                         "SAMPLE"};
    for (int i = 0; i < 14; ++i)
        if (semantic == kNames[i])
            return i;
    return -1;
}

struct PassRecord {
    UINT technique = 0, pass = 0;
    std::string name;
    std::vector<AnnotationRecord> annotations;
    std::vector<DWORD> vertexTokens; // synthesized vs_3_0 stream (GetPassDesc)
};

struct TechniqueRecord {
    UINT index = 0;
    std::string name;
    std::vector<AnnotationRecord> annotations;
    std::vector<std::unique_ptr<PassRecord>> passes;
};

std::vector<AnnotationRecord> MakeAnnotations(const std::vector<FxAnnotation>& in) {
    std::vector<AnnotationRecord> out;
    for (const auto& a : in) {
        AnnotationRecord r;
        r.name = a.name;
        r.type = a.type;
        r.value = a.value;
        r.numbers = Numbers(a.value);
        DescribeType(a.type, std::string(), &r.desc);
        out.push_back(std::move(r));
    }
    for (auto& r : out) {
        r.desc.Name = r.name.c_str();
        r.desc.Semantic = nullptr;
        r.desc.Bytes = r.desc.Rows * r.desc.Columns * 4;
    }
    return out;
}

class Sm6Effect;

class PassHook final : public d3d9rhi::NativePass {
public:
    Sm6Effect* owner = nullptr;
    bool Apply(rhi::Context& context, const rhi::PipelineDesc& hostState,
               const std::vector<rhi::VertexElement>& layout) override;
    const char* Label() const override { return label.c_str(); }
    int InputType(const char* semantic, unsigned index) const override;
    bool UsesStage(rhi::ShaderStage stage) const override;
    bool NeedsAdjacency() const override { return adjacency; }
    unsigned PatchPoints() const override { return patchPoints; }
    bool adjacency = false;
    unsigned patchPoints = 0;
    std::string label; // "file.fx  Technique/Pass" (GPU timing)
};

class Sm6Effect final : public ID3DXEffect {
public:
    Sm6Effect(IDirect3DDevice9* device, std::unique_ptr<FxEffect> fx, ID3DXEffectPool* pool)
        : device_(device), pool_(pool), fx_(std::move(fx)) {
        device_->AddRef();
        if (pool_ != nullptr)
            pool_->AddRef();
        hook_.owner = this;
        const FxDocument& doc = fx_->Document();
        for (std::size_t i = 0; i < doc.parameters.size(); ++i) {
            const FxParameter& p = doc.parameters[i];
            if (p.isStatic)
                continue;
            // `Texture2D X : register(tN);` without semantic / annotations is a
            // host slot (MMD's s0 shadow buffer, like MME's
            // `sampler DefSampler : register(s0)`): not an effect parameter
            // MMEffect should see (it would log "texture is not available").
            if (p.klass == FxParameterClass::Texture && p.semantic.empty() &&
                !p.registerHint.empty() && p.initializer.empty() && p.annotations.empty())
                continue;
            // RW textures / buffers and StructuredBuffer / ByteAddressBuffer are
            // bound by the runtime (compute outputs, effect resources); MMEffect
            // has no type for them.  Textures reading an effect resource
            // (`< string Resource = "X"; >`) are not MME textures either.
            if (p.klass == FxParameterClass::Other)
                continue;
            bool effectResource = false;
            for (const auto& a : p.annotations)
                effectResource = effectResource || _stricmp(a.name.c_str(), "Resource") == 0;
            if (effectResource)
                continue;
            auto r = std::make_unique<ParameterRecord>();
            r->index = static_cast<int>(i);
            r->source = &p;
            r->annotations = MakeAnnotations(p.annotations);
            DescribeType(p.type, p.arraySuffix, &r->desc);
            r->desc.Name = p.name.c_str();
            r->desc.Semantic = p.semantic.empty() ? nullptr : p.semantic.c_str();
            r->desc.Annotations = static_cast<UINT>(r->annotations.size());
            // As D3DX reports it. MMEffect creates nothing for a `shared`
            // parameter without annotations (another effect provides it).
            if (p.isShared)
                r->desc.Flags |= D3DX_PARAMETER_SHARED;
            r->desc.Bytes = r->desc.Rows * r->desc.Columns * 4 * (std::max)(1u, r->desc.Elements);
            Register(r.get());
            for (auto& a : r->annotations)
                Register(&a);
            params_.push_back(std::move(r));
        }
        for (std::size_t t = 0; t < doc.techniques.size(); ++t) {
            auto tech = std::make_unique<TechniqueRecord>();
            tech->index = static_cast<UINT>(t);
            tech->name = doc.techniques[t].name;
            tech->annotations = MakeAnnotations(doc.techniques[t].annotations);
            for (std::size_t p = 0; p < doc.techniques[t].passes.size(); ++p) {
                auto pass = std::make_unique<PassRecord>();
                pass->technique = static_cast<UINT>(t);
                pass->pass = static_cast<UINT>(p);
                pass->name = doc.techniques[t].passes[p].name;
                pass->annotations = MakeAnnotations(doc.techniques[t].passes[p].annotations);
                Register(pass.get());
                for (auto& a : pass->annotations)
                    Register(&a);
                tech->passes.push_back(std::move(pass));
            }
            Register(tech.get());
            for (auto& a : tech->annotations)
                Register(&a);
            techniques_.push_back(std::move(tech));
            for (std::size_t p = 0; p < doc.techniques[t].passes.size(); ++p)
                for (int parameter : fx_->PassComputeOutputs(static_cast<std::uint32_t>(t),
                                                             static_cast<std::uint32_t>(p)))
                    computeOutputs_.insert(parameter);
        }
        textureGeneration_ = d3d9rhi::TextureGeneration();
        current_ = techniques_.empty() ? nullptr : techniques_.front().get();
        if (pool_ != nullptr)
            for (auto& p : params_)
                if (p->source->isShared)
                    Share(p.get());
    }

    ~Sm6Effect() {
        d3d9rhi::SetNativePass(device_, nullptr);
        for (auto& p : params_) {
            if (p->texture != nullptr)
                p->texture->Release();
            if (p->shared != nullptr)
                p->shared->Release(); // the pool keeps the value while others use it
        }
        if (pool_ != nullptr)
            pool_->Release();
        device_->Release();
    }

    FxEffect& Fx() { return *fx_; }
    IDirect3DDevice9* HostDevice() const { return device_; }
    UINT ActiveTechnique() const { return current_ != nullptr ? current_->index : 0; }
    UINT ActivePass() const { return activePass_; }

    // ---- IUnknown ----
    STDMETHOD(QueryInterface)(REFIID riid, void** out) override {
        if (out == nullptr)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == kIidEffect || riid == kIidBaseEffect) {
            *out = static_cast<ID3DXEffect*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHOD_(ULONG, AddRef)() override { return ++refs_; }
    STDMETHOD_(ULONG, Release)() override {
        const ULONG n = --refs_;
        if (n == 0)
            delete this;
        return n;
    }

    // ---- descriptions ----
    STDMETHOD(GetDesc)(D3DXEFFECT_DESC* desc) override {
        if (desc == nullptr)
            return D3DERR_INVALIDCALL;
        desc->Creator = "MikuDanceStudio FxEffect (SM6)";
        desc->Parameters = static_cast<UINT>(params_.size());
        desc->Techniques = static_cast<UINT>(techniques_.size());
        desc->Functions = 0;
        return D3D_OK;
    }
    STDMETHOD(GetParameterDesc)(D3DXHANDLE handle, D3DXPARAMETER_DESC* desc) override {
        if (desc == nullptr)
            return D3DERR_INVALIDCALL;
        if (auto* p = Param(handle)) {
            *desc = p->desc;
            return D3D_OK;
        }
        if (auto* a = Annotation(handle)) {
            *desc = a->desc;
            return D3D_OK;
        }
        return D3DERR_INVALIDCALL;
    }
    STDMETHOD(GetTechniqueDesc)(D3DXHANDLE handle, D3DXTECHNIQUE_DESC* desc) override {
        auto* t = Technique(handle);
        if (t == nullptr || desc == nullptr)
            return D3DERR_INVALIDCALL;
        desc->Name = t->name.c_str();
        desc->Passes = static_cast<UINT>(t->passes.size());
        desc->Annotations = static_cast<UINT>(t->annotations.size());
        return D3D_OK;
    }
    STDMETHOD(GetPassDesc)(D3DXHANDLE handle, D3DXPASS_DESC* desc) override {
        auto* p = Pass(handle);
        if (p == nullptr || desc == nullptr)
            return D3DERR_INVALIDCALL;
        desc->Name = p->name.c_str();
        desc->Annotations = static_cast<UINT>(p->annotations.size());
        // DXIL has no D3D9 token stream.  MMEffect's SAS scan reads the shader
        // version and the vertex inputs (D3DXGetShaderInputSemantics) from
        // these, so hand it a vs_3_0 stream holding only `dcl` declarations of
        // the reflected vertex inputs, and a version-only ps_3_0 stream.
        static const DWORD kPs[] = {0xFFFF0300u, 0x0000FFFFu};
        const auto& source = fx_->Document().techniques[p->technique].passes[p->pass];
        if (source.vertexShader.present() && p->vertexTokens.empty()) {
            p->vertexTokens.push_back(0xFFFE0300u);
            DWORD reg = 0;
            for (const auto& input : fx_->PassVertexInputs(p->technique, p->pass)) {
                const int usage = DeclUsageOf(input.first);
                if (usage < 0 || reg >= 16)
                    continue;
                p->vertexTokens.push_back(0x0200001Fu); // dcl, 2 parameter tokens
                p->vertexTokens.push_back(0x80000000u | static_cast<DWORD>(usage) |
                                          ((input.second & 0xFu) << 16));
                p->vertexTokens.push_back(0x900F0000u | reg++); // v# .xyzw
            }
            p->vertexTokens.push_back(0x0000FFFFu);
        }
        desc->pVertexShaderFunction = source.vertexShader.present() ? p->vertexTokens.data() : nullptr;
        desc->pPixelShaderFunction = source.pixelShader.present() ? kPs : nullptr;
        return D3D_OK;
    }
    STDMETHOD(GetFunctionDesc)(D3DXHANDLE, D3DXFUNCTION_DESC*) override { return D3DERR_INVALIDCALL; }

    // ---- handles ----
    STDMETHOD_(D3DXHANDLE, GetParameter)(D3DXHANDLE parent, UINT index) override {
        if (parent != nullptr)
            return nullptr; // struct members are not exposed
        return index < params_.size() ? H(params_[index].get()) : nullptr;
    }
    STDMETHOD_(D3DXHANDLE, GetParameterByName)(D3DXHANDLE parent, const char* name) override {
        if (parent != nullptr || name == nullptr)
            return nullptr;
        for (auto& p : params_)
            if (p->source->name == name)
                return H(p.get());
        return nullptr;
    }
    STDMETHOD_(D3DXHANDLE, GetParameterBySemantic)(D3DXHANDLE parent, const char* semantic) override {
        if (parent != nullptr || semantic == nullptr)
            return nullptr;
        std::string wanted = semantic;
        for (auto& c : wanted)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        for (auto& p : params_)
            if (p->source->semantic == wanted)
                return H(p.get());
        return nullptr;
    }
    STDMETHOD_(D3DXHANDLE, GetParameterElement)(D3DXHANDLE, UINT) override { return nullptr; }
    STDMETHOD_(D3DXHANDLE, GetTechnique)(UINT index) override {
        return index < techniques_.size() ? H(techniques_[index].get()) : nullptr;
    }
    STDMETHOD_(D3DXHANDLE, GetTechniqueByName)(const char* name) override {
        if (name == nullptr)
            return nullptr;
        for (auto& t : techniques_)
            if (t->name == name)
                return H(t.get());
        return nullptr;
    }
    STDMETHOD_(D3DXHANDLE, GetPass)(D3DXHANDLE technique, UINT index) override {
        auto* t = Technique(technique);
        return t != nullptr && index < t->passes.size() ? H(t->passes[index].get()) : nullptr;
    }
    STDMETHOD_(D3DXHANDLE, GetPassByName)(D3DXHANDLE technique, const char* name) override {
        auto* t = Technique(technique);
        if (t == nullptr || name == nullptr)
            return nullptr;
        for (auto& p : t->passes)
            if (p->name == name)
                return H(p.get());
        return nullptr;
    }
    STDMETHOD_(D3DXHANDLE, GetFunction)(UINT) override { return nullptr; }
    STDMETHOD_(D3DXHANDLE, GetFunctionByName)(const char*) override { return nullptr; }
    STDMETHOD_(D3DXHANDLE, GetAnnotation)(D3DXHANDLE object, UINT index) override {
        auto* list = Annotations(object);
        return list != nullptr && index < list->size() ? H(&(*list)[index]) : nullptr;
    }
    STDMETHOD_(D3DXHANDLE, GetAnnotationByName)(D3DXHANDLE object, const char* name) override {
        auto* list = Annotations(object);
        if (list == nullptr || name == nullptr)
            return nullptr;
        for (auto& a : *list)
            if (_stricmp(a.name.c_str(), name) == 0)
                return H(&a);
        return nullptr;
    }

    // ---- values ----
    STDMETHOD(SetValue)(D3DXHANDLE handle, const void* data, UINT bytes) override {
        auto* p = Param(handle);
        if (p == nullptr || data == nullptr)
            return D3DERR_INVALIDCALL;
        if (p->desc.Class == D3DXPC_OBJECT) {
            if (p->desc.Type == D3DXPT_STRING)
                return SetString(handle, *static_cast<const char* const*>(data));
            if (bytes >= sizeof(void*))
                return SetTexture(handle, *static_cast<IDirect3DBaseTexture9* const*>(data));
            return D3DERR_INVALIDCALL;
        }
        if (p->shared != nullptr)
            return SetShared(p, p->shared->SetValue(p->sharedHandle, data, bytes));
        if (p->desc.Type == D3DXPT_INT || p->desc.Type == D3DXPT_BOOL)
            return Ok(fx_->SetInts(p->index, static_cast<const std::int32_t*>(data), bytes / 4));
        return Ok(fx_->SetFloats(p->index, static_cast<const float*>(data), bytes / 4));
    }
    STDMETHOD(GetValue)(D3DXHANDLE handle, void* data, UINT bytes) override {
        if (data == nullptr)
            return D3DERR_INVALIDCALL;
        if (auto* a = Annotation(handle)) {
            if (a->desc.Type == D3DXPT_STRING && bytes >= sizeof(char*)) {
                *static_cast<const char**>(data) = a->value.c_str();
                return D3D_OK;
            }
            std::memset(data, 0, bytes);
            const UINT n = std::min<UINT>(bytes / 4, static_cast<UINT>(a->numbers.size()));
            for (UINT i = 0; i < n; ++i) {
                if (a->desc.Type == D3DXPT_FLOAT)
                    static_cast<float*>(data)[i] = a->numbers[i];
                else
                    static_cast<INT*>(data)[i] = static_cast<INT>(a->numbers[i]);
            }
            return D3D_OK;
        }
        auto* p = Param(handle);
        if (p == nullptr)
            return D3DERR_INVALIDCALL;
        if (p->desc.Class == D3DXPC_OBJECT) {
            if (p->desc.Type == D3DXPT_STRING && bytes >= sizeof(char*)) {
                *static_cast<const char**>(data) = p->stringValue.c_str();
                return D3D_OK;
            }
            IDirect3DBaseTexture9* t = nullptr;
            GetTexture(handle, &t);
            if (bytes >= sizeof(void*))
                *static_cast<IDirect3DBaseTexture9**>(data) = t;
            return D3D_OK;
        }
        if (p->shared != nullptr)
            return p->shared->GetValue(p->sharedHandle, data, bytes);
        std::vector<float> v(bytes / 4);
        fx_->GetFloats(p->index, v.data(), static_cast<std::uint32_t>(v.size()));
        if (p->desc.Type == D3DXPT_INT || p->desc.Type == D3DXPT_BOOL)
            for (std::size_t i = 0; i < v.size(); ++i)
                static_cast<INT*>(data)[i] = static_cast<INT>(v[i]);
        else
            std::memcpy(data, v.data(), v.size() * 4);
        return D3D_OK;
    }
    STDMETHOD(SetBool)(D3DXHANDLE h, BOOL b) override { return SetInt(h, b ? 1 : 0); }
    STDMETHOD(GetBool)(D3DXHANDLE h, BOOL* b) override {
        INT i = 0;
        const HRESULT hr = GetInt(h, &i);
        if (b != nullptr)
            *b = i != 0;
        return hr;
    }
    STDMETHOD(SetBoolArray)(D3DXHANDLE h, const BOOL* b, UINT count) override {
        return SetIntArray(h, reinterpret_cast<const INT*>(b), count);
    }
    STDMETHOD(GetBoolArray)(D3DXHANDLE h, BOOL* b, UINT count) override {
        return GetIntArray(h, reinterpret_cast<INT*>(b), count);
    }
    STDMETHOD(SetInt)(D3DXHANDLE h, INT n) override { return SetIntArray(h, &n, 1); }
    STDMETHOD(GetInt)(D3DXHANDLE h, INT* n) override { return GetIntArray(h, n, 1); }
    STDMETHOD(SetIntArray)(D3DXHANDLE h, const INT* n, UINT count) override {
        auto* p = Param(h);
        if (p == nullptr || n == nullptr)
            return D3DERR_INVALIDCALL;
        if (p->shared != nullptr)
            return SetShared(p, p->shared->SetIntArray(p->sharedHandle, n, count));
        if (p->desc.Type == D3DXPT_FLOAT) {
            std::vector<float> f(n, n + count);
            return Ok(fx_->SetFloats(p->index, f.data(), count));
        }
        return Ok(fx_->SetInts(p->index, reinterpret_cast<const std::int32_t*>(n), count));
    }
    STDMETHOD(GetIntArray)(D3DXHANDLE h, INT* n, UINT count) override {
        if (n == nullptr)
            return D3DERR_INVALIDCALL;
        std::vector<float> f(count);
        const HRESULT hr = GetFloatArray(h, f.data(), count);
        for (UINT i = 0; i < count; ++i)
            n[i] = static_cast<INT>(f[i]);
        return hr;
    }
    STDMETHOD(SetFloat)(D3DXHANDLE h, FLOAT f) override { return SetFloatArray(h, &f, 1); }
    STDMETHOD(GetFloat)(D3DXHANDLE h, FLOAT* f) override { return GetFloatArray(h, f, 1); }
    STDMETHOD(SetFloatArray)(D3DXHANDLE h, const FLOAT* f, UINT count) override {
        auto* p = Param(h);
        if (p == nullptr || f == nullptr)
            return D3DERR_INVALIDCALL;
        if (p->shared != nullptr)
            return SetShared(p, p->shared->SetFloatArray(p->sharedHandle, f, count));
        return Ok(fx_->SetFloats(p->index, f, count));
    }
    STDMETHOD(GetFloatArray)(D3DXHANDLE h, FLOAT* f, UINT count) override {
        if (f == nullptr)
            return D3DERR_INVALIDCALL;
        if (auto* a = Annotation(h)) {
            for (UINT i = 0; i < count; ++i)
                f[i] = i < a->numbers.size() ? a->numbers[i] : 0.0f;
            return D3D_OK;
        }
        auto* p = Param(h);
        if (p == nullptr)
            return D3DERR_INVALIDCALL;
        PullShared(p);
        return Ok(fx_->GetFloats(p->index, f, count));
    }
    STDMETHOD(SetVector)(D3DXHANDLE h, const D3DXVECTOR4* v) override {
        if (auto* p = Param(h); p != nullptr && p->shared != nullptr && v != nullptr)
            return SetShared(p, p->shared->SetVector(p->sharedHandle, v));
        return SetFloatArray(h, reinterpret_cast<const FLOAT*>(v), 4);
    }
    STDMETHOD(GetVector)(D3DXHANDLE h, D3DXVECTOR4* v) override {
        return GetFloatArray(h, reinterpret_cast<FLOAT*>(v), 4);
    }
    STDMETHOD(SetVectorArray)(D3DXHANDLE h, const D3DXVECTOR4* v, UINT count) override {
        if (auto* p = Param(h); p != nullptr && p->shared != nullptr && v != nullptr)
            return SetShared(p, p->shared->SetVectorArray(p->sharedHandle, v, count));
        return SetFloatArray(h, reinterpret_cast<const FLOAT*>(v), count * 4);
    }
    STDMETHOD(GetVectorArray)(D3DXHANDLE h, D3DXVECTOR4* v, UINT count) override {
        return GetFloatArray(h, reinterpret_cast<FLOAT*>(v), count * 4);
    }
    STDMETHOD(SetMatrix)(D3DXHANDLE h, const D3DMATRIX* m) override {
        if (auto* p = Param(h); p != nullptr && p->shared != nullptr && m != nullptr)
            return SetShared(p, p->shared->SetMatrix(p->sharedHandle,
                                                     reinterpret_cast<const D3DXMATRIX*>(m)));
        return SetFloatArray(h, reinterpret_cast<const FLOAT*>(m), 16);
    }
    STDMETHOD(GetMatrix)(D3DXHANDLE h, D3DMATRIX* m) override {
        return GetFloatArray(h, reinterpret_cast<FLOAT*>(m), 16);
    }
    STDMETHOD(SetMatrixArray)(D3DXHANDLE h, const D3DMATRIX* m, UINT count) override {
        if (auto* p = Param(h); p != nullptr && p->shared != nullptr && m != nullptr)
            return SetShared(p, p->shared->SetMatrixArray(
                                    p->sharedHandle, reinterpret_cast<const D3DXMATRIX*>(m), count));
        return SetFloatArray(h, reinterpret_cast<const FLOAT*>(m), count * 16);
    }
    STDMETHOD(GetMatrixArray)(D3DXHANDLE h, D3DMATRIX* m, UINT count) override {
        return GetFloatArray(h, reinterpret_cast<FLOAT*>(m), count * 16);
    }
    STDMETHOD(SetMatrixPointerArray)(D3DXHANDLE h, const D3DMATRIX** m, UINT count) override {
        std::vector<float> f(static_cast<std::size_t>(count) * 16);
        for (UINT i = 0; i < count; ++i)
            std::memcpy(&f[i * 16], m[i], 64);
        return SetMatrixArray(h, reinterpret_cast<const D3DMATRIX*>(f.data()), count);
    }
    STDMETHOD(GetMatrixPointerArray)(D3DXHANDLE h, D3DMATRIX** m, UINT count) override {
        for (UINT i = 0; i < count; ++i) {
            std::vector<float> f(16 * (i + 1));
            GetFloatArray(h, f.data(), 16 * (i + 1));
            std::memcpy(static_cast<void*>(m[i]), &f[i * 16], 64);
        }
        return D3D_OK;
    }
    STDMETHOD(SetMatrixTranspose)(D3DXHANDLE h, const D3DMATRIX* m) override {
        return SetMatrixTransposeArray(h, m, 1);
    }
    STDMETHOD(GetMatrixTranspose)(D3DXHANDLE h, D3DMATRIX* m) override {
        return GetMatrixTransposeArray(h, m, 1);
    }
    STDMETHOD(SetMatrixTransposeArray)(D3DXHANDLE h, const D3DMATRIX* m, UINT count) override {
        std::vector<float> f(static_cast<std::size_t>(count) * 16);
        const float* src = reinterpret_cast<const float*>(m);
        for (UINT k = 0; k < count; ++k)
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    f[k * 16 + r * 4 + c] = src[k * 16 + c * 4 + r];
        return SetMatrixArray(h, reinterpret_cast<const D3DMATRIX*>(f.data()), count);
    }
    STDMETHOD(GetMatrixTransposeArray)(D3DXHANDLE h, D3DMATRIX* m, UINT count) override {
        std::vector<float> f(static_cast<std::size_t>(count) * 16);
        const HRESULT hr = GetFloatArray(h, f.data(), count * 16);
        float* dst = reinterpret_cast<float*>(m);
        for (UINT k = 0; k < count; ++k)
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    dst[k * 16 + r * 4 + c] = f[k * 16 + c * 4 + r];
        return hr;
    }
    STDMETHOD(SetMatrixTransposePointerArray)(D3DXHANDLE h, const D3DMATRIX** m, UINT count) override {
        std::vector<D3DMATRIX> copy(count);
        for (UINT i = 0; i < count; ++i)
            copy[i] = *m[i];
        return SetMatrixTransposeArray(h, copy.data(), count);
    }
    STDMETHOD(GetMatrixTransposePointerArray)(D3DXHANDLE h, D3DMATRIX** m, UINT count) override {
        std::vector<D3DMATRIX> copy(count);
        const HRESULT hr = GetMatrixTransposeArray(h, copy.data(), count);
        for (UINT i = 0; i < count; ++i)
            *m[i] = copy[i];
        return hr;
    }
    STDMETHOD(SetString)(D3DXHANDLE h, const char* s) override {
        auto* p = Param(h);
        if (p == nullptr || s == nullptr)
            return D3DERR_INVALIDCALL;
        p->stringValue = s;
        return D3D_OK;
    }
    STDMETHOD(GetString)(D3DXHANDLE h, const char** s) override {
        if (s == nullptr)
            return D3DERR_INVALIDCALL;
        if (auto* a = Annotation(h)) {
            *s = a->value.c_str();
            return D3D_OK;
        }
        if (auto* p = Param(h)) {
            *s = p->stringValue.c_str();
            return D3D_OK;
        }
        return D3DERR_INVALIDCALL;
    }
    STDMETHOD(SetTexture)(D3DXHANDLE h, IDirect3DBaseTexture9* texture) override {
        auto* p = Param(h);
        if (p == nullptr)
            return D3DERR_INVALIDCALL;
        if (p->shared != nullptr)
            return SetShared(p, p->shared->SetTexture(p->sharedHandle, texture));
        BindTexture(p, texture);
        return D3D_OK;
    }
    STDMETHOD(GetTexture)(D3DXHANDLE h, IDirect3DBaseTexture9** texture) override {
        auto* p = Param(h);
        if (p == nullptr || texture == nullptr)
            return D3DERR_INVALIDCALL;
        PullShared(p);
        *texture = p->texture;
        if (*texture != nullptr)
            (*texture)->AddRef();
        return D3D_OK;
    }
    STDMETHOD(GetPixelShader)(D3DXHANDLE, IDirect3DPixelShader9** s) override {
        if (s != nullptr)
            *s = nullptr;
        return D3DERR_INVALIDCALL;
    }
    STDMETHOD(GetVertexShader)(D3DXHANDLE, IDirect3DVertexShader9** s) override {
        if (s != nullptr)
            *s = nullptr;
        return D3DERR_INVALIDCALL;
    }
    STDMETHOD(SetArrayRange)(D3DXHANDLE, UINT, UINT) override { return D3D_OK; }

    // ---- ID3DXEffect ----
    STDMETHOD(GetPool)(ID3DXEffectPool** pool) override {
        if (pool != nullptr) {
            *pool = pool_;
            if (pool_ != nullptr)
                pool_->AddRef();
        }
        return D3D_OK;
    }
    STDMETHOD(SetTechnique)(D3DXHANDLE technique) override {
        auto* t = Technique(technique);
        if (t == nullptr)
            return D3DERR_INVALIDCALL;
        current_ = t;
        return D3D_OK;
    }
    STDMETHOD_(D3DXHANDLE, GetCurrentTechnique)() override { return current_ != nullptr ? H(current_) : nullptr; }
    STDMETHOD(ValidateTechnique)(D3DXHANDLE technique) override {
        return Technique(technique) != nullptr ? D3D_OK : D3DERR_INVALIDCALL;
    }
    STDMETHOD(FindNextValidTechnique)(D3DXHANDLE technique, D3DXHANDLE* next) override {
        if (next == nullptr)
            return D3DERR_INVALIDCALL;
        UINT start = 0;
        if (technique != nullptr) {
            auto* t = Technique(technique);
            start = t != nullptr ? t->index + 1 : static_cast<UINT>(techniques_.size());
        }
        *next = start < techniques_.size() ? H(techniques_[start].get()) : nullptr;
        return D3D_OK;
    }
    STDMETHOD_(BOOL, IsParameterUsed)(D3DXHANDLE, D3DXHANDLE) override { return TRUE; }
    STDMETHOD(Begin)(UINT* passes, DWORD) override {
        if (current_ == nullptr)
            return D3DERR_INVALIDCALL;
        if (passes != nullptr)
            *passes = static_cast<UINT>(current_->passes.size());
        return D3D_OK;
    }
    STDMETHOD(BeginPass)(UINT pass) override {
        if (current_ == nullptr || pass >= current_->passes.size())
            return D3DERR_INVALIDCALL;
        activePass_ = pass;
        {
            const std::wstring& path = path_;
            const std::size_t slash = path.find_last_of(L"\\/");
            const std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
            hook_.label = WideToUtf8(name.c_str()) + "  " +
                          current_->name + "/" + current_->passes[pass]->name;
        }
        hook_.adjacency = fx_->PassNeedsAdjacency(ActiveTechnique(), pass);
        hook_.patchPoints = fx_->PassPatchPoints(ActiveTechnique(), pass);
        d3d9rhi::SetNativePass(device_, &hook_);
        if (fx_->PassHasCompute(ActiveTechnique(), pass))
            RunCompute(pass);
        streamOutput_ = fx_->PassHasStreamOutput(ActiveTechnique(), pass);
        if (streamOutput_)
            fx_->BeginStreamOutput();
        return D3D_OK;
    }
    void EndStreamOutput() {
        if (!streamOutput_)
            return;
        streamOutput_ = false;
        if (rhi::Device* rhi = d3d9rhi::GetRhiDevice(device_))
            rhi->ImmediateContext().SetStreamOutput(nullptr, false);
    }
    // GPU textures can be replaced (EnableUnorderedAccess): re-resolve the
    // rhi pointers FxEffect holds whenever any texture was replaced.
    void RefreshTextures() {
        for (const auto& r : params_) // another effect may have set a shared one
            PullShared(r.get());
        const std::uint64_t generation = d3d9rhi::TextureGeneration();
        if (generation == textureGeneration_)
            return;
        textureGeneration_ = generation;
        for (const auto& r : params_)
            if (r->texture != nullptr)
                fx_->SetTexture(r->index, d3d9rhi::GetRhiTexture(r->texture));
    }
    void RunCompute(UINT pass) {
        std::vector<IDirect3DBaseTexture9*> written;
        RefreshTextures(); // shared targets: pick up the current texture first
        for (int parameter : fx_->PassComputeOutputs(ActiveTechnique(), pass))
            for (const auto& r : params_)
                if (r->index == parameter && r->texture != nullptr) {
                    d3d9rhi::EnableUnorderedAccess(r->texture);
                    written.push_back(r->texture);
                }
        RefreshTextures();
        const std::string label = hook_.label + " (compute)";
        std::string error;
        const bool ok = d3d9rhi::RunCompute(
            device_, label.c_str(), written.data(), written.size(),
            [&](rhi::Context& context, const rhi::HostSlots& host) {
                return fx_->DispatchPass(context, ActiveTechnique(), pass, &error, &host);
            });
        if (!ok && !error.empty())
            Report(hook_.label + " (compute): " + error);
    }
    // Once per distinct message and effect (draw-time problems repeat every frame).
    void Report(const std::string& message) {
        OutputDebugStringA(("[MikuDanceStudio][effect] " + message + "\n").c_str());
        if (!reported_.insert(message).second)
            return;
        if (EffectMessageSink sink = g_messageSink.load())
            sink(path_.c_str(), message.c_str());
    }
    STDMETHOD(CommitChanges)() override { return D3D_OK; } // applied at every draw
    STDMETHOD(EndPass)() override {
        EndStreamOutput();
        d3d9rhi::SetNativePass(device_, nullptr);
        return D3D_OK;
    }
    STDMETHOD(End)() override {
        EndStreamOutput();
        d3d9rhi::SetNativePass(device_, nullptr);
        return D3D_OK;
    }
    STDMETHOD(GetDevice)(IDirect3DDevice9** device) override {
        if (device == nullptr)
            return D3DERR_INVALIDCALL;
        *device = device_;
        device_->AddRef();
        return D3D_OK;
    }
    STDMETHOD(OnLostDevice)() override {
        for (const auto& p : params_)
            if (p->shared != nullptr) {
                // Drop this effect's copy so that it does not keep a default-pool
                // texture alive across Reset (the next draw reads the pool again).
                if (p->desc.Class == D3DXPC_OBJECT)
                    BindTexture(p.get(), nullptr);
                p->shared->OnLostDevice();
            }
        return D3D_OK;
    }
    STDMETHOD(OnResetDevice)() override {
        for (const auto& p : params_)
            if (p->shared != nullptr)
                p->shared->OnResetDevice();
        return D3D_OK;
    }
    STDMETHOD(SetStateManager)(ID3DXEffectStateManager*) override { return D3D_OK; }
    STDMETHOD(GetStateManager)(ID3DXEffectStateManager** manager) override {
        if (manager != nullptr)
            *manager = nullptr;
        return D3D_OK;
    }
    STDMETHOD(BeginParameterBlock)() override { return D3DERR_INVALIDCALL; }
    STDMETHOD_(D3DXHANDLE, EndParameterBlock)() override { return nullptr; }
    STDMETHOD(ApplyParameterBlock)(D3DXHANDLE) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(DeleteParameterBlock)(D3DXHANDLE) override { return D3DERR_INVALIDCALL; }
    STDMETHOD(CloneEffect)(IDirect3DDevice9* device, ID3DXEffect** effect) override {
        // MMEffect clones a cached effect for every further assignment.  The
        // clone recompiles from the same file and copies the parameter values.
        if (effect == nullptr)
            return D3DERR_INVALIDCALL;
        *effect = nullptr;
        std::vector<D3DXMACRO> macros;
        for (const auto& d : defines_)
            macros.push_back({d.first.c_str(), d.second.c_str()});
        macros.push_back({nullptr, nullptr});
        std::string errors;
        const HRESULT hr = CreateShaderModel6Effect(device != nullptr ? device : device_,
                                                    path_.c_str(), macros.data(), effect, &errors,
                                                    pool_);
        if (FAILED(hr))
            return hr;
        auto* clone = static_cast<Sm6Effect*>(*effect);
        for (std::size_t i = 0; i < params_.size() && i < clone->params_.size(); ++i) {
            const auto& from = *params_[i];
            if (from.shared != nullptr && clone->params_[i]->shared != nullptr)
                continue; // one value in the pool
            if (from.desc.Class == D3DXPC_OBJECT) {
                if (from.texture != nullptr)
                    clone->SetTexture(H(clone->params_[i].get()), from.texture);
                clone->params_[i]->stringValue = from.stringValue;
                continue;
            }
            std::vector<float> values((std::max)(1u, from.desc.Bytes / 4));
            fx_->GetFloats(from.index, values.data(), static_cast<std::uint32_t>(values.size()));
            clone->fx_->SetFloats(from.index, values.data(), static_cast<std::uint32_t>(values.size()));
        }
        return D3D_OK;
    }

    void SetSource(const wchar_t* path, const D3DXMACRO* defines) {
        path_ = path;
        for (const D3DXMACRO* d = defines; d != nullptr && d->Name != nullptr; ++d)
            defines_.emplace_back(d->Name, d->Definition != nullptr ? d->Definition : "");
    }
    STDMETHOD(SetRawValue)(D3DXHANDLE h, const void* data, UINT offset, UINT bytes) override {
        auto* p = Param(h);
        if (p == nullptr || data == nullptr || (offset % 4) != 0)
            return D3DERR_INVALIDCALL;
        std::vector<float> v((offset + bytes + 3) / 4);
        fx_->GetFloats(p->index, v.data(), static_cast<std::uint32_t>(v.size()));
        std::memcpy(reinterpret_cast<std::uint8_t*>(v.data()) + offset, data, bytes);
        if (p->shared != nullptr)
            return SetShared(p, p->shared->SetFloatArray(p->sharedHandle, v.data(),
                                                         static_cast<UINT>(v.size())));
        return Ok(fx_->SetFloats(p->index, v.data(), static_cast<std::uint32_t>(v.size())));
    }

private:
    static D3DXHANDLE H(const void* record) { return static_cast<D3DXHANDLE>(record); }
    static HRESULT Ok(bool ok) { return ok ? D3D_OK : D3DERR_INVALIDCALL; }

    void BindTexture(ParameterRecord* p, IDirect3DBaseTexture9* texture) {
        if (texture != nullptr)
            texture->AddRef();
        if (p->texture != nullptr)
            p->texture->Release();
        p->texture = texture;
        if (texture != nullptr && computeOutputs_.count(p->index) != 0)
            d3d9rhi::EnableUnorderedAccess(texture); // before taking its rhi texture
        fx_->SetTexture(p->index, d3d9rhi::GetRhiTexture(texture));
    }

    // ---- `shared` parameters ----
    void Share(ParameterRecord* p) {
        const CreateD3dxEffectFn create = D3dxCreateEffect();
        if (create == nullptr)
            return;
        for (const bool withInitializer : {true, false}) {
            const std::string text = SharedDeclaration(*p->source, p->desc, withInitializer);
            if (text.empty())
                return;
            ID3DXEffect* effect = nullptr;
            ID3DXBuffer* errors = nullptr;
            const HRESULT hr = create(device_, text.data(), static_cast<UINT>(text.size()), nullptr,
                                      nullptr, 0, pool_, &effect, &errors);
            if (errors != nullptr)
                errors->Release();
            if (FAILED(hr))
                continue;
            p->shared = effect;
            p->sharedHandle = effect->GetParameterByName(nullptr, p->source->name.c_str());
            // the pool may already hold a value from an effect loaded earlier
            PullShared(p);
            return;
        }
        OutputDebugStringA(("[MikuDanceStudio][effect] cannot share parameter " + p->source->name +
                            "\n").c_str());
    }
    HRESULT SetShared(ParameterRecord* p, HRESULT hr) {
        if (SUCCEEDED(hr))
            PullShared(p);
        return hr;
    }
    // Copies the pool's current value into this effect.
    void PullShared(ParameterRecord* p) {
        ID3DXEffect* s = p->shared;
        if (s == nullptr)
            return;
        const D3DXHANDLE h = p->sharedHandle;
        if (p->desc.Class == D3DXPC_OBJECT) {
            IDirect3DBaseTexture9* texture = nullptr;
            if (FAILED(s->GetTexture(h, &texture)))
                return;
            if (texture != p->texture)
                BindTexture(p, texture);
            if (texture != nullptr)
                texture->Release();
            return;
        }
        const UINT elements = (std::max)(1u, p->desc.Elements);
        if (p->desc.Class == D3DXPC_MATRIX_ROWS || p->desc.Class == D3DXPC_MATRIX_COLUMNS) {
            std::vector<D3DXMATRIX> m(elements);
            const HRESULT hr = p->desc.Elements == 0 ? s->GetMatrix(h, m.data())
                                                     : s->GetMatrixArray(h, m.data(), elements);
            if (SUCCEEDED(hr))
                fx_->SetFloats(p->index, reinterpret_cast<const float*>(m.data()), elements * 16);
            return;
        }
        const UINT count = p->desc.Rows * p->desc.Columns * elements;
        if (p->desc.Type == D3DXPT_FLOAT) {
            std::vector<float> v(count);
            if (SUCCEEDED(s->GetFloatArray(h, v.data(), count)))
                fx_->SetFloats(p->index, v.data(), count);
        } else {
            std::vector<INT> v(count);
            if (SUCCEEDED(s->GetIntArray(h, v.data(), count)))
                fx_->SetInts(p->index, reinterpret_cast<const std::int32_t*>(v.data()), count);
        }
    }

    void Register(const void* record) { handles_.insert(record); }
    bool Known(D3DXHANDLE h) const { return h != nullptr && handles_.count(h) != 0; }

    ParameterRecord* Param(D3DXHANDLE h) {
        if (h == nullptr)
            return nullptr;
        for (auto& p : params_)
            if (H(p.get()) == h)
                return p.get();
        if (Known(h))
            return nullptr; // a handle of another kind
        for (auto& p : params_) // name lookup, like D3DX
            if (p->source->name == h)
                return p.get();
        return nullptr;
    }
    AnnotationRecord* Annotation(D3DXHANDLE h) {
        if (!Known(h))
            return nullptr;
        for (auto& p : params_)
            for (auto& a : p->annotations)
                if (H(&a) == h)
                    return &a;
        for (auto& t : techniques_) {
            for (auto& a : t->annotations)
                if (H(&a) == h)
                    return &a;
            for (auto& pass : t->passes)
                for (auto& a : pass->annotations)
                    if (H(&a) == h)
                        return &a;
        }
        return nullptr;
    }
    TechniqueRecord* Technique(D3DXHANDLE h) {
        if (h == nullptr)
            return nullptr;
        for (auto& t : techniques_)
            if (H(t.get()) == h)
                return t.get();
        if (Known(h))
            return nullptr;
        for (auto& t : techniques_)
            if (t->name == h)
                return t.get();
        return nullptr;
    }
    PassRecord* Pass(D3DXHANDLE h) {
        if (!Known(h))
            return nullptr;
        for (auto& t : techniques_)
            for (auto& p : t->passes)
                if (H(p.get()) == h)
                    return p.get();
        return nullptr;
    }
    std::vector<AnnotationRecord>* Annotations(D3DXHANDLE h) {
        if (auto* p = Param(h))
            return &p->annotations;
        if (auto* t = Technique(h))
            return &t->annotations;
        if (auto* p = Pass(h))
            return &p->annotations;
        return nullptr;
    }

    std::atomic<ULONG> refs_{1};
    IDirect3DDevice9* device_;
    ID3DXEffectPool* pool_; // host's pool for `shared` parameters, or null
    std::unique_ptr<FxEffect> fx_;
    std::vector<std::unique_ptr<ParameterRecord>> params_;
    std::vector<std::unique_ptr<TechniqueRecord>> techniques_;
    std::set<const void*> handles_;
    TechniqueRecord* current_ = nullptr;
    UINT activePass_ = 0;
    PassHook hook_;
    std::wstring path_;
    std::vector<std::pair<std::string, std::string>> defines_;
    std::set<std::string> reported_;
    std::set<int> computeOutputs_; // texture parameters written by compute passes
    std::uint64_t textureGeneration_ = 0;
    bool streamOutput_ = false; // the active pass streams out (ConstructGSWithSO)
};

int PassHook::InputType(const char* semantic, unsigned index) const {
    return owner->Fx().PassInputType(owner->ActiveTechnique(), owner->ActivePass(), semantic, index);
}

bool PassHook::UsesStage(rhi::ShaderStage stage) const {
    return owner->Fx().PassHasStage(owner->ActiveTechnique(), owner->ActivePass(), stage);
}

bool PassHook::Apply(rhi::Context& context, const rhi::PipelineDesc& hostState,
                     const std::vector<rhi::VertexElement>& layout) {
    owner->RefreshTextures();
    owner->Fx().SetVertexLayout(layout);
    // MMD draws with an alpha test (alpha 0 is not drawn and writes no depth);
    // SM4-SM6 has no such state, so the effect's pixel shaders do it.
    DWORD enable = FALSE, function = D3DCMP_ALWAYS, reference = 0;
    IDirect3DDevice9* device = owner->HostDevice();
    device->GetRenderState(D3DRS_ALPHATESTENABLE, &enable);
    device->GetRenderState(D3DRS_ALPHAFUNC, &function);
    device->GetRenderState(D3DRS_ALPHAREF, &reference);
    if (function < 1 || function > 8)
        function = D3DCMP_ALWAYS;
    owner->Fx().SetHostAlphaTest(enable != FALSE, static_cast<rhi::Compare>(function),
                                 static_cast<float>(reference & 0xFF) / 255.0f);
    std::string error;
    if (!owner->Fx().ApplyPass(context, owner->ActiveTechnique(), owner->ActivePass(), hostState, &error)) {
        if (!error.empty()) // empty: compute-only pass, nothing to draw
            owner->Report(label + ": " + error);
        return false;
    }
    return true;
}

} // namespace

bool IsNativeEffectFile(const wchar_t* path) {
    std::string text;
    return path != nullptr && ReadFile(path, &text) &&
           (SourceMentionsShaderModel6(text) || SourceMentionsShaderModel4Or5(text));
}

bool IsShaderModel6EffectFile(const wchar_t* path) {
    // Kept for MMEffect's call site: every effect D3DX cannot compile (SM4 /
    // SM5 / SM6) takes the FxEffect route.
    return IsNativeEffectFile(path);
}

HRESULT CreateNativeEffect(IDirect3DDevice9* device, const wchar_t* path,
                           const D3DXMACRO* defines, ID3DXEffect** effect, std::string* errors,
                           ID3DXEffectPool* pool) {
    if (effect == nullptr || path == nullptr)
        return D3DERR_INVALIDCALL;
    *effect = nullptr;
    std::string text;
    const bool sm6 = ReadFile(path, &text) && SourceMentionsShaderModel6(text);
    rhi::Device* rhiDevice = d3d9rhi::GetRhiDevice(device);
    if (rhiDevice == nullptr || (sm6 && rhiDevice->GetBackend() != rhi::Backend::D3D12)) {
        if (errors != nullptr)
            *errors += sm6 ? "This effect uses Shader Model 6, which needs the native DX12 renderer "
                             "(File > Renderer > DirectX 12, or --renderer=dx12).\n"
                           : "This effect uses Shader Model 4/5, which needs the native DX11 or DX12 "
                             "renderer (File > Renderer > DirectX 11 / 12).\n";
        return D3DERR_NOTAVAILABLE;
    }
    std::string source;
    if (!ReadFile(path, &source)) {
        if (errors != nullptr)
            *errors += "cannot read the effect file\n";
        return D3DERR_NOTFOUND;
    }
    FxEffectOptions options;
    for (const D3DXMACRO* d = defines; d != nullptr && d->Name != nullptr; ++d)
        options.defines.push_back({d->Name, d->Definition != nullptr ? d->Definition : ""});
    std::string error;
    auto fx = FxEffect::LoadFromMemory(*rhiDevice, source, WideToUtf8(path), options, &error);
    if (fx == nullptr) {
        if (errors != nullptr)
            *errors += error + "\n";
        return E_FAIL;
    }
    auto* created = new Sm6Effect(device, std::move(fx), pool);
    created->SetSource(path, defines);
    *effect = created;
    return D3D_OK;
}

void SetEffectMessageSink(EffectMessageSink sink) {
    g_messageSink.store(sink);
}

HRESULT CreateShaderModel6Effect(IDirect3DDevice9* device, const wchar_t* path,
                                 const D3DXMACRO* defines, ID3DXEffect** effect,
                                 std::string* errors, ID3DXEffectPool* pool) {
    return CreateNativeEffect(device, path, defines, effect, errors, pool);
}

} // namespace mikudancestudio::effect
